cmake_minimum_required(VERSION 3.13)
project(miot-ble-sdk C)

set(CMAKE_C_STANDARD 11)

add_library(miot-ble-sdk STATIC
    src/miot_spec.c
    src/miot_props.c
    src/miot_crypto.c
    src/miot_ag2.c
    src/miot_device.c
    src/miot_auth.c
    src/miot_profiles.c
    src/miot_beacon.c
)
target_include_directories(miot-ble-sdk PUBLIC include)
target_compile_options(miot-ble-sdk PRIVATE -Wall -Wextra)

add_executable(test_spec test/test_spec.c)
target_link_libraries(test_spec PRIVATE miot-ble-sdk)

add_executable(test_psk test/test_psk.c)
target_link_libraries(test_psk PRIVATE miot-ble-sdk)

add_executable(test_adv_probe test/test_adv_probe.c)
target_link_libraries(test_adv_probe PRIVATE miot-ble-sdk)

# SET（App→设备，控制下发）方向的编解码回归：对象格式与设备→App 不同，
# 且类型码必须与 miot-spec 枚举一致，否则 App 整帧丢弃。
add_executable(test_spec_set test/host_spec_set.c)
target_link_libraries(test_spec_set PRIVATE miot-ble-sdk)

# 温湿度计 3 Pro 完整官方 spec 的属性表回归（5.1026/6.x/7.1/8.1/9.x）
add_executable(test_t3pro_spec test/test_t3pro_spec.c)
target_link_libraries(test_t3pro_spec PRIVATE miot-ble-sdk)

# 抓包回放执行器（供 tools/replay_matrix.py 与 ctest 调用）
add_executable(host_replay test/host_replay.c)
target_link_libraries(host_replay PRIVATE miot-ble-sdk)

# ---- 每台设备一个示例目录（见 README 设备清单） ----
set(EXAMPLES
    scale_s400
    thermometer
    night_light
    repeller
    button
    button_event
    sensor_hcho
    sensor_door
    sensor_motion
    sensor_leak
    thermo_t3m
    daikin_bry_bridge
)
foreach(ex IN LISTS EXAMPLES)
    string(REPLACE "_" "-" bin "example-${ex}")
    add_executable(${bin} examples/${ex}/main.c)
    target_link_libraries(${bin} PRIVATE miot-ble-sdk)
endforeach()

enable_testing()
add_test(NAME spec COMMAND test_spec)
add_test(NAME psk COMMAND test_psk)
add_test(NAME adv_probe COMMAND test_adv_probe)
add_test(NAME spec_set COMMAND test_spec_set)
add_test(NAME t3pro_spec COMMAND test_t3pro_spec)
add_test(NAME replay COMMAND host_replay)
