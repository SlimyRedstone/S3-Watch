#pragma once

#include <cstdint>

namespace esp_brookesia::apps {

	// QMI8658 accelerometer + gyroscope on the BSP I2C bus. Thread-safe.
	// start() / stop() are counted. Setters and reads: false while stopped.
	class Imu {
	 public:
		enum class AccelRange : uint8_t { G2, G4, G8, G16 };
		enum class GyroRange : uint8_t {
			DPS16,
			DPS32,
			DPS64,
			DPS128,
			DPS256,
			DPS512,
			DPS1024,
			DPS2048
		};
		// With the gyro on, every rate is ~0.9x (gyro clock): HZ_250 -> 224 Hz.
		enum class Odr : uint8_t {
			HZ_8000,
			HZ_4000,
			HZ_2000,
			HZ_1000,
			HZ_500,
			HZ_250,
			HZ_125,
			HZ_62_5,
			HZ_31_25
		};

		struct Axes {
			float x, y, z;
		};

		// First start(): accel +-8g 250 Hz, gyro off. false: no IMU on the bus.
		static bool start();
		// Last stop(): both sensors off, settings back to the start() defaults.
		static void stop();
		static bool isRunning();

		static bool setAccel(AccelRange range, Odr odr);
		// enabled false: gyro off.
		static bool setGyro(
				bool enabled, GyroRange range = GyroRange::DPS512,
				Odr odr = Odr::HZ_250);

		static bool readAccel(Axes &g);
		static bool readGyro(Axes &dps);	// false while the gyro is off
		static bool readTemperature(float &celsius);

		// On-chip step detector: one INT1 pulse (GPIO21) per step.
		static bool enablePedometer();
	};

}	 // namespace esp_brookesia::apps
