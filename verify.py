from pathlib import Path
import hashlib, struct, subprocess

test = Path(__file__).resolve().parent / "tests/test_shadow.c"
subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(test.with_name("test_boot.c")), "-o", "boot-test"], check=True)
subprocess.run(["./boot-test"], check=True)
subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(test),
                "-o", "shadow-test"], check=True)
subprocess.run(["./shadow-test"], check=True)

subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(test.with_name("test_store.c")), "-o", "store-test"], check=True)
subprocess.run(["./store-test"], check=True)

for side in ("R_trackball", "L_trackpad"):
    build = Path(f"build_{side}/zephyr")
    config = (build / ".config").read_text().splitlines()
    assert "CONFIG_ZMK_SETTINGS_RESET_ON_START=y" not in config
    assert "CONFIG_ZMK_BLE_CLEAR_BONDS_ON_START=y" not in config
    assert "CONFIG_FLASH_LOAD_OFFSET=0x27000" in config
    for key in ("SYSTEM_CLOCK_WAIT_FOR_AVAILABILITY", "NRF_RTC_TIMER",
                "CLOCK_CONTROL_NRF_K32SRC_XTAL"):
        assert f"CONFIG_{key}=y" in config, (side, key)
    print(side, "PASS LF clock startup overlap")
    if side.startswith("R"):
        symbols = (build / "zmk.elf").read_bytes()
        for name in (b"sosho_nvs_steps", b"sosho_reject", b"sosho_nvs_counting", b"sosho_guard", b"sosho_air", b"guard_check", b"sosho_wake_read", b"capture_off"):
            assert name + b"\0" in symbols, name
        print("PASS startup counters linked")
    if side.startswith("R"):
        for expected in ("CONFIG_BT_CTLR_PRIVACY=y", "CONFIG_BT_LL_SW_SPLIT=y",
                         "CONFIG_BT_FILTER_ACCEPT_LIST=y", "CONFIG_BT_CTLR_FILTER_ACCEPT_LIST=y"):
            assert expected in config, expected
        print("PASS controller privacy and accept list enabled")
        for key in ("BT_AUTO_PHY_UPDATE", "BT_PHY_UPDATE", "BT_CTLR_PHY_2M",
                    "ZMK_SPLIT_ROLE_CENTRAL", "ZMK_STUDIO", "ZMK_RUNTIME_COMBO"):
            assert f"CONFIG_{key}=y" in config, key
        assert "# CONFIG_BT_CTLR_ASSERT_OVERHEAD_START is not set" in config
        for sym in (b"sosho_trial_phy", b"sosho_control", b"sosho_links_read"):
            assert sym + b"\0" in symbols, sym
        print("PASS late radio event skip, split auto PHY and PC control trace")
        for line in config:
            if line.startswith(("CONFIG_BT_CONN_PARAM_UPDATE_TIMEOUT=", "CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS=")):
                print("DIAG", line)
        for expected in ("CONFIG_BT_SETTINGS=y", "CONFIG_SETTINGS_NVS=y",
                         "# CONFIG_BT_SETTINGS_CCC_LAZY_LOADING is not set",
                         "CONFIG_NVS_LOOKUP_CACHE=y", "CONFIG_NVS_LOOKUP_CACHE_SIZE=2048"):
            assert expected in config, expected
        print("PASS eager CCC restore and 2048-entry NVS lookup cache")
        assert b"sosho_scan_log" in (build / "zmk.elf").read_bytes()
        for line in config:
            if any(key in line for key in ("CONFIG_BT_SETTINGS_CCC_LAZY_LOADING",
                        "CONFIG_NVS_LOOKUP_CACHE", "CONFIG_SETTINGS_NVS_NAME_CACHE",
                        "CONFIG_BT_RX_", "CONFIG_BT_RECV_", "CONFIG_MAIN_THREAD_PRIORITY",
                        "CONFIG_NUM_PREEMPT_PRIORITIES", "CONFIG_SYS_CLOCK_TICKS_PER_SEC",
                        "CONFIG_BT_LL_", "CONFIG_NVS_DATA_CRC")):
                print("DIAG", line)
        assert b"startup_scan" in (build / "zmk.elf").read_bytes()
        assert b"sosho_boot_host" in (build / "zmk.elf").read_bytes()
        assert b"soshoboot/0" in (build / "zmk.elf").read_bytes()
        for key in ("STUDIO_LOCKING", "STUDIO_LOCK_ON_DISCONNECT",
                    "STUDIO_LOCK_BLE_DIRECT_ADVERTISING_ON_UNLOCK"):
            assert f"CONFIG_ZMK_{key}=y" not in config, key
        assert not any(line.startswith("CONFIG_ZMK_STUDIO_LOCK_IDLE_TIMEOUT_SEC=")
                       and not line.endswith("=0") for line in config)
        print("PASS Studio starts unlocked, no idle or disconnect relock")
        for key in ("STUDIO", "STUDIO_RPC", "STUDIO_TRANSPORT_BLE", "STUDIO_TRANSPORT_UART",
                    "BLE_ACTIVE_PROFILE_ONLY", "RUNTIME_SENSOR_ROTATE_STUDIO_RPC",
                    "RUNTIME_COMBO_STUDIO_RPC", "RUNTIME_MACRO_STUDIO_RPC",
                    "BEHAVIOR_LOCAL_ID_TYPE_SETTINGS_TABLE", "PMW3610_STUDIO_RPC",
                    "FAST_KEYMAP_STUDIO_RPC", "KSCAN_DIAGNOSTICS_STUDIO_RPC",
                    "DEFAULT_LAYER_STUDIO_RPC", "OS_DETECTION_STUDIO_RPC",
                    "SETTINGS_RPC_STUDIO", "BLE_MANAGEMENT_STUDIO_RPC",
                    "DEVICE_INFO_STUDIO_RPC", "BATTERY_HISTORY_STUDIO_RPC",
                    "RUNTIME_INPUT_PROCESSOR_STUDIO_RPC", "WATCHDOG_STUDIO_RPC",
                    "INPUT_STREAM_FEATURE_STUDIO_RPC", "PHYSICAL_LAYOUTS_FEATURE_STUDIO_RPC"):
            assert f"CONFIG_ZMK_{key}=y" in config, key
        dts = (build / "zephyr.dts").read_text()
        assert dts.count("sensor-bindings =") == 6, "Missing per-layer dial bindings"
        assert 'flavor = "hold-preferred"' in dts and "sosho_num" in dts
        assert "hold-trigger-key-positions =" not in dts.split("sosho_num {",1)[1].split("};",1)[0]
        assert "force-awake;" in dts.split("trackball@0 {", 1)[1].split("};", 1)[0]
        assert "CONFIG_PMW3610=y" in config
    else:
        assert "CONFIG_INPUT_PINNACLE=y" in config
        for expected in ("CONFIG_BT_SETTINGS=y", "CONFIG_SETTINGS_NVS=y",
                         "# CONFIG_BT_SETTINGS_CCC_LAZY_LOADING is not set",
                         "CONFIG_NVS_LOOKUP_CACHE=y", "CONFIG_NVS_LOOKUP_CACHE_SIZE=2048"):
            assert expected in config, expected
        print("PASS left eager CCC restore and 2048-entry NVS lookup cache")
    assert "CONFIG_NRF_STORE_REBOOT_TYPE_GPREGRET=y" in config
    assert "CONFIG_REBOOT=y" in config
    assert "CONFIG_DT_HAS_ZMK_BEHAVIOR_RESET_ENABLED=y" in config
    for item in config:
        if item.startswith(("CONFIG_BT_MAX_PAIRED=", "CONFIG_BT_MAX_CONN=", "CONFIG_BT_CTLR_TX_PWR_DBM=",
                            "CONFIG_BT_PERIPHERAL_PREF_", "CONFIG_ZMK_SPLIT_BLE_PREF_", "CONFIG_USB_HID_POLL_")):
            print(side, item)
    image = Path(f"firmware/sosho_{side}.uf2").read_bytes()
    data = b"".join(image[i+32:i+288] for i in range(0, len(image), 512))
    assert (b"sosholrn" in data) == side.startswith("R")
    assert (b"sosho__shadow\x00" in data) == side.startswith("R")
    if side.startswith("R"):
        symbols = (build / "zmk.elf").read_bytes()
        for sym in ("sosho_timing","sosho_combo_begin","sosho_combo_timeout","sosho_position", "sosho_erase", "sosho_decision", "sosho_before_restart", "restore_learning", "save_worker"):
            assert sym.encode() + b"\x00" in symbols, sym
    assert image and len(image) % 512 == 0
    for index in range(len(image) // 512):
        off = index * 512
        a,b,flags,addr,size,n,total,family = struct.unpack_from("<8I",image,off)
        assert (a,b,family) == (0x0a324655,0x9e5d5157,0xada52840)
        assert struct.unpack_from("<I",image,off+508)[0] == 0x0ab16f30
        assert n == index and total * 512 == len(image)
        assert size == 256 and 0x27000 <= addr and addr + size <= 0xec000
    print(side, len(image), hashlib.sha256(image).hexdigest(), "verified")
