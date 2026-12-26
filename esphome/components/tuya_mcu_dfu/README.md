# tuya_mcu_dfu, patched

A copy of [JesseMcL/esphome_tuya_mcu_dfu](https://github.com/JesseMcL/esphome_tuya_mcu_dfu) at commit [`57facad`](https://github.com/JesseMcL/esphome_tuya_mcu_dfu/tree/57facad14d2d1eddc5ff076d60ba0231a6d368ae/components/tuya_mcu_dfu), [MIT](LICENSE) licensed. The one change: it uses `tuya::TuyaUART`, so that it builds with ESPHome 2026.12, where [esphome#22291](https://github.com/esphome/esphome/pull/22291) split the `tuya` component. It no longer builds with older ESPHome.

TODO: delete this copy, and point `external_components` back at the upstream repository, once upstream builds with ESPHome 2026.12 or newer.
