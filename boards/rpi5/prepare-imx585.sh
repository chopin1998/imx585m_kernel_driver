#!/usr/bin/env bash
# TC-IMX585 30-to-22-pin adapter on Raspberry Pi 5 CAM/DISP1.
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
dir=$(cd -- "$(dirname -- "$0")" && pwd)
case "${IMX585_LANES:-4}" in
    2) lane_arg=() ;;
    4) lane_arg=(4lane) ;;
    *) echo "IMX585_LANES must be 2 or 4" >&2; exit 2 ;;
esac
camera_ready() {
    local node=/sys/bus/i2c/devices/11-001a
    [[ -L $node/driver && $(basename "$(readlink -f "$node/driver")") == imx585m ]] &&
        grep -Fxq 'imx585 11-001a' "$node"/video4linux/v4l-subdev*/name 2>/dev/null
}
grep -azFq 'raspberrypi,5-model-b' /proc/device-tree/compatible || { echo "Expected Raspberry Pi 5 Model B" >&2; exit 1; }
if camera_ready; then
    node=$(basename "$(dirname "$(find /sys/bus/i2c/devices/11-001a/video4linux -name name -print -quit)")")
    lanes=$(v4l2-ctl -d "/dev/$node" -L | awk '/csi_2_data_lanes/{sub(/.*value=/,""); print $1}')
    [[ "$lanes" == "${IMX585_LANES:-4}" ]] && exit 0
    echo "Already configured with $lanes lanes. Stop capture and change the sensor overlay first." >&2
    exit 1
fi
(( EUID == 0 )) || { echo "Run with sudo to configure the CAM1 clock and sensor." >&2; exit 1; }
modprobe imx585m
# Refuse to reconfigure PWM1 or PLL_VIDEO if another RP1 peripheral already owns them.
rp1_base=/proc/device-tree/axi/pcie@1000120000/rp1
pwm_node=$rp1_base/pwm@9c000
own_clock=0
if dtoverlay -l | grep -Eq '^[[:space:]]*[[:digit:]]+: tc-imx585-xclk([[:space:]]|$)'; then own_clock=1; fi
if (( own_clock )) && [[ -L /sys/bus/i2c/devices/11-001a/driver ]] &&
   [[ $(basename "$(readlink -f /sys/bus/i2c/devices/11-001a/driver)") == rawcam-imx585 ]]; then
    echo "Replacing fallback rawcam-imx585 binding on 11-001a with imx585m..." >&2
    dtoverlay -r starvis2 || {
        echo "Failed to unload starvis2 overlay (stop rawcamd/capture first, or reboot)." >&2
        exit 1
    }
    for ((i=0;i<20;i++)); do
        [[ ! -d /sys/bus/i2c/devices/11-001a ]] && break
        sleep .1
    done
fi
dt_disabled() { [[ ! -f $1/status || $(tr -d '\0' < "$1/status") == disabled ]]; }
if [[ -d /sys/bus/i2c/devices/11-001a ]] ||
   { (( ! own_clock )) && { ! dt_disabled "$pwm_node" || ! dt_disabled "$rp1_base/vec@144000" || ! dt_disabled "$rp1_base/dpi@148000"; }; }; then
    echo "CAM1 sensor address, RP1 PWM1, or RP1 VEC/DPI PLL_VIDEO already configured. Check existing overlays and fan ownership." >&2
    exit 1
fi
tmp=$(mktemp -d)
channel=0 sensor=0
cleanup() {
    local rc=$?
    if (( rc != 0 )); then
        if (( sensor )); then dtoverlay -r starvis2 || true; fi
        if (( channel )); then
            pinctrl set 48 no pd
            echo 0 > "$p/pwm0/enable" || true
            echo 0 > "$p/unexport" || true
        fi
        # On Pi kernel 6.18.65 rp1_pwm_remove can Oops. Keep the idle
        # controller registered until reboot, including on failed probes.
    fi
    rm -f "$tmp/tc-imx585-xclk.dtbo"
    rmdir "$tmp"
}
trap cleanup EXIT
dtc -q -@ -I dts -O dtb -o "$tmp/tc-imx585-xclk.dtbo" "$dir/tc-imx585-xclk.dts"
if (( ! own_clock )); then dtoverlay -d "$tmp" tc-imx585-xclk; fi
p=
for ((i=0;i<30;i++)); do
    for dev in /sys/class/pwm/pwmchip*; do
        case "$(readlink -f "$dev")" in *1f0009c000.pwm/*) p=$dev;; esac
    done
    [[ -n $p ]] && break
    sleep .1
done
[[ -n $p ]] || { echo "CAM1 PWM controller not found" >&2; exit 1; }
[[ -d "$p/pwm0" ]] || echo 0 > "$p/export"
channel=1
period_ns=42
if [[ $(uname -r) == 6.18.65+rpt-rpi-2712 ]]; then
    # This downstream PWM driver writes round(period / 21ns) to RANGE.
    # Hardware counts 0..RANGE inclusive. RANGE=1, DUTY=1 at 48 MHz
    # produces 24 MHz; RANGE=2 would feed the sensor 16 MHz.
    period_ns=25
fi
if [[ -f "$p/pwm0/duty_cycle" ]] && (( $(< "$p/pwm0/duty_cycle") > period_ns )); then
    echo 0 > "$p/pwm0/duty_cycle"
fi
echo "$period_ns" > "$p/pwm0/period"
echo 21 > "$p/pwm0/duty_cycle"
echo 1 > "$p/pwm0/enable"
pinctrl set 48 a0
dtoverlay starvis2 "${lane_arg[@]}" compatible=rawcam,imx585m
sensor=1
for ((i=0;i<30;i++)); do
    camera_ready && exit 0
    sleep .1
done
echo "IMX585 failed to bind on CAM/DISP1, check XCLK and the adapter." >&2
exit 1
