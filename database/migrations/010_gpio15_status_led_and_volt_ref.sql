-- Migrate status LED default from deprecated inbuilt RGB (GPIO 48) to single GPIO 15,
-- and remap any existing relays configured on GPIO 15 to safe GPIO 16.
ALTER TABLE device_io_configs
  ALTER COLUMN status_led_mode SET DEFAULT 'single_gpio',
  ALTER COLUMN status_single_led_gpio SET DEFAULT 15;

UPDATE device_io_configs
SET status_led_mode = 'single_gpio',
    status_single_led_gpio = 15,
    status_rgb_gpio = 15
WHERE status_led_mode = 'inbuilt_rgb'
   OR status_single_led_gpio = 2
   OR status_rgb_gpio = 48;

UPDATE device_relays
SET gpio_pin = 16
WHERE gpio_pin = 15;
