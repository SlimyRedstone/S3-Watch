#include "Imu.hpp"

#include <mutex>

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "Imu";

		constexpr uint8_t I2C_ADDR	 = 0x6B;
		constexpr uint32_t I2C_HZ		 = 400000;
		constexpr int I2C_TIMEOUT_MS = 50;

		constexpr uint8_t REG_WHO_AM_I = 0x00;
		constexpr uint8_t REG_CTRL1		 = 0x02;
		constexpr uint8_t REG_CTRL2		 = 0x03;
		constexpr uint8_t REG_CTRL3		 = 0x04;
		constexpr uint8_t REG_CTRL7		 = 0x08;
		constexpr uint8_t REG_CTRL8		 = 0x09;
		constexpr uint8_t REG_CTRL9		 = 0x0A;
		constexpr uint8_t REG_TEMP_L	 = 0x33;
		constexpr uint8_t REG_AX_L		 = 0x35;
		constexpr uint8_t REG_GX_L		 = 0x3B;
		constexpr uint8_t WHO_AM_I		 = 0x05;

		// Address auto-increment, big endian.
		constexpr uint8_t CTRL1_DEFAULT	 = 0x60;
		constexpr uint8_t CTRL1_INT1_EN	 = 1 << 3;
		constexpr uint8_t CTRL7_ACCEL_EN = 1 << 0;
		constexpr uint8_t CTRL7_GYRO_EN	 = 1 << 1;
		// Motion events go to INT2 by default; GPIO21 is wired to INT1.
		constexpr uint8_t CTRL8_INT1_SEL					= 1 << 6;
		constexpr uint8_t CTRL8_PEDO_EN						= 1 << 4;
		constexpr uint8_t CMD_CONFIGURE_PEDOMETER = 0x0D;
		constexpr uint8_t CMD_ACK									= 0x00;

		constexpr Imu::AccelRange DEFAULT_ACCEL_RANGE = Imu::AccelRange::G8;
		constexpr Imu::GyroRange DEFAULT_GYRO_RANGE		= Imu::GyroRange::DPS512;
		constexpr Imu::Odr DEFAULT_ODR								= Imu::Odr::HZ_250;

		std::mutex s_lock;	// everything below
		i2c_master_dev_handle_t s_dev = nullptr;
		int s_users										= 0;
		uint8_t s_ctrl1, s_ctrl2, s_ctrl3, s_ctrl7;
		float s_g_per_lsb, s_dps_per_lsb;

		uint8_t range_odr(uint8_t range, Imu::Odr odr) {
			return (uint8_t)((range << 4) | (uint8_t)odr);
		}

		float accel_scale(Imu::AccelRange range) {
			return (float)(2 << (int)range) / 32768.0f;
		}

		float gyro_scale(Imu::GyroRange range) {
			return (float)(16 << (int)range) / 32768.0f;
		}

		void reset_settings() {
			s_ctrl1				= CTRL1_DEFAULT;
			s_ctrl2				= range_odr((uint8_t)DEFAULT_ACCEL_RANGE, DEFAULT_ODR);
			s_ctrl3				= range_odr((uint8_t)DEFAULT_GYRO_RANGE, DEFAULT_ODR);
			s_ctrl7				= CTRL7_ACCEL_EN;
			s_g_per_lsb		= accel_scale(DEFAULT_ACCEL_RANGE);
			s_dps_per_lsb = gyro_scale(DEFAULT_GYRO_RANGE);
		}

		bool write_reg(uint8_t reg, uint8_t val) {
			const uint8_t buf[2] = { reg, val };
			return i2c_master_transmit(s_dev, buf, sizeof(buf), I2C_TIMEOUT_MS)
						 == ESP_OK;
		}

		bool read_regs(uint8_t reg, uint8_t *data, size_t len) {
			return i2c_master_transmit_receive(
								 s_dev, &reg, 1, data, len, I2C_TIMEOUT_MS)
						 == ESP_OK;
		}

		int16_t le16(const uint8_t *b) { return (int16_t)((b[1] << 8) | b[0]); }

		bool read_axes(uint8_t reg, float scale, Imu::Axes &out) {
			uint8_t b[6];
			if (!read_regs(reg, b, sizeof(b))) return false;
			out.x = le16(&b[0]) * scale;
			out.y = le16(&b[2]) * scale;
			out.z = le16(&b[4]) * scale;
			return true;
		}

		// s_lock held.
		bool open_device() {
			if (s_dev != nullptr) return true;
			i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
			if (bus == nullptr) return false;
			i2c_device_config_t cfg = {};
			cfg.dev_addr_length			= I2C_ADDR_BIT_LEN_7;
			cfg.device_address			= I2C_ADDR;
			cfg.scl_speed_hz				= I2C_HZ;
			if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
				s_dev = nullptr;
				return false;
			}
			uint8_t who = 0;
			if (!read_regs(REG_WHO_AM_I, &who, 1) || who != WHO_AM_I) {
				ESP_LOGW(TAG, "QMI8658 not found (who=0x%02X)", who);
				i2c_master_bus_rm_device(s_dev);
				s_dev = nullptr;
				return false;
			}
			return true;
		}

	}	 // namespace

	bool Imu::start() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_users > 0) {
			s_users++;
			return true;
		}
		if (!open_device()) return false;
		reset_settings();
		if (!write_reg(REG_CTRL1, s_ctrl1) || !write_reg(REG_CTRL2, s_ctrl2)
				|| !write_reg(REG_CTRL7, s_ctrl7)) {
			ESP_LOGW(TAG, "QMI8658 setup failed");
			return false;
		}
		s_users = 1;
		ESP_LOGI(TAG, "QMI8658 OK");
		return true;
	}

	void Imu::stop() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_users == 0 || --s_users > 0) return;
		reset_settings();
		write_reg(REG_CTRL1, s_ctrl1);
		write_reg(REG_CTRL7, 0);
		ESP_LOGI(TAG, "QMI8658 off");
	}

	bool Imu::isRunning() {
		std::lock_guard<std::mutex> lock(s_lock);
		return s_users > 0;
	}

	bool Imu::setAccel(AccelRange range, Odr odr) {
		std::lock_guard<std::mutex> lock(s_lock);
		const uint8_t ctrl2 = range_odr((uint8_t)range, odr);
		if (s_users == 0 || !write_reg(REG_CTRL2, ctrl2)) return false;
		s_ctrl2			= ctrl2;
		s_g_per_lsb = accel_scale(range);
		return true;
	}

	bool Imu::setGyro(bool enabled, GyroRange range, Odr odr) {
		std::lock_guard<std::mutex> lock(s_lock);
		const uint8_t ctrl3 = range_odr((uint8_t)range, odr);
		const uint8_t ctrl7
				= enabled ? (s_ctrl7 | CTRL7_GYRO_EN) : (s_ctrl7 & ~CTRL7_GYRO_EN);
		if (s_users == 0 || !write_reg(REG_CTRL3, ctrl3)
				|| !write_reg(REG_CTRL7, ctrl7))
			return false;
		s_ctrl3				= ctrl3;
		s_ctrl7				= ctrl7;
		s_dps_per_lsb = gyro_scale(range);
		return true;
	}

	bool Imu::readAccel(Axes &g) {
		std::lock_guard<std::mutex> lock(s_lock);
		return s_users > 0 && read_axes(REG_AX_L, s_g_per_lsb, g);
	}

	bool Imu::readGyro(Axes &dps) {
		std::lock_guard<std::mutex> lock(s_lock);
		return s_users > 0 && (s_ctrl7 & CTRL7_GYRO_EN)
					 && read_axes(REG_GX_L, s_dps_per_lsb, dps);
	}

	bool Imu::readTemperature(float &celsius) {
		std::lock_guard<std::mutex> lock(s_lock);
		uint8_t b[2];
		if (s_users == 0 || !read_regs(REG_TEMP_L, b, sizeof(b))) return false;
		celsius = le16(b) / 256.0f;
		return true;
	}

	bool Imu::enablePedometer() {
		std::lock_guard<std::mutex> lock(s_lock);
		const uint8_t ctrl1 = s_ctrl1 | CTRL1_INT1_EN;
		uint8_t ctrl8				= 0;
		if (s_users == 0 || !write_reg(REG_CTRL1, ctrl1)
				|| !read_regs(REG_CTRL8, &ctrl8, 1)
				|| !write_reg(REG_CTRL8, ctrl8 | CTRL8_PEDO_EN | CTRL8_INT1_SEL)
				|| !write_reg(REG_CTRL9, CMD_CONFIGURE_PEDOMETER))
			return false;
		s_ctrl1 = ctrl1;
		vTaskDelay(pdMS_TO_TICKS(5));	 // acknowledged in under 2 ms
		return write_reg(REG_CTRL9, CMD_ACK);
	}

}	 // namespace esp_brookesia::apps
