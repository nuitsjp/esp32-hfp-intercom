"""Run portable C tests, including the two SDK hook bodies with host doubles."""
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "generated"
sys.path.insert(0, str(ROOT / "tools"))
import prepare
import vectors


def run(name, *sources, flags=()):
    exe = OUT / (name + ".exe")
    subprocess.run(["clang", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", "main",
                    "-I", OUT, *flags, "-I", OUT / "doubles", *sources, "-o", exe],
                   cwd=ROOT, check=True)
    subprocess.run([exe], cwd=ROOT, check=True)


def main():
    vectors.generate()
    for header in ("esp_timer.h", "esp_bt_main.h", "esp_gap_bt_api.h", "esp_hf_ag_api.h",
                   "esp_random.h", "esp_system.h", "esp_bt_defs.h", "esp_err.h",
                   "esp_partition.h", "nvs.h", "nvs_flash.h", "esp_bt.h", "sdkconfig.h",
                   "freertos/FreeRTOS.h", "freertos/task.h", "freertos/queue.h"):
        f = OUT / "doubles" / header
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text("/* Doubles are defined in the test. */\n")
    # Compile the project's drawing and key routines without physical SPI initialization.
    panel = (ROOT / "main/panel.c").read_text()
    (OUT / "panel.inc").write_text(panel[panel.index("enum { W"):panel.index("void panel_init")] +
                                  panel[panel.index("int button("):])
    (OUT / "hooks.inc").write_text(prepare.LOOKUP + """
static void receive(unsigned sco_inx, BT_HDR *p_data, int status)
{
""" + prepare.packet() + "\n}\n")
    # Compile only from the user's prepared SDK, never package its implementation.
    btm = (prepare.SDK / prepare.BT / "stack/btm/btm_sco.c").read_text(encoding="utf8")
    (OUT / "credits.inc").write_text(btm[btm.index("static void ic_return_slots("):
                                        btm.index("void btm_sco_process_num_completed_pkts ")])
    start = btm.index("void btm_sco_acl_removed (")
    (OUT / "acl.inc").write_text(btm[start:btm.index("\n}", start)+2])
    run("credits", "tests/credits_test.c")
    run("control", "tests/control_test.c", "main/control.c")
    run("relay", "tests/relay_test.c", "main/relay.c")
    run("path", "tests/relay_test.c", "main/relay.c", flags=["-DCONFIG_INTERCOM_PROBE=1"])
    run("hooks", "tests/hooks_test.c", "main/relay.c")
    run("settings", "tests/settings_test.c")
    api = prepare.SDK / prepare.BT / "api/include/api"
    run("radio", "tests/radio_test.c", flags=["-I", api])
    # Same non-probe debug hook signature in all builds, as in IDF's warning flags.
    # Use SDK status values from esp_hf_defs.h but keep the mocked API entry points.
    menu_flags = ["-Wno-unused-parameter", "-idirafter", api]
    for variant in ("device", "probe", "lab"):
        extra = [] if variant == "device" else [f"-DCONFIG_INTERCOM_{variant.upper()}=1"]
        run("menu_" + variant, "tests/menu_test.c", "main/control.c", "main/relay.c",
            flags=[*menu_flags, *extra])


if __name__ == "__main__":
    main()
