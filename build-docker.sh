#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE_DIR="$ROOT_DIR/.build/zmk-docker"
FIRMWARE_DIR="$ROOT_DIR/firmware"
IMAGE="${ZMK_DOCKER_IMAGE:-zmkfirmware/zmk-build-arm:stable}"
TARGET="all"
UPDATE=0

usage() {
    cat <<'EOF'
Usage: ./build-docker.sh [all|left|right|ph_left|reset] [--update]

  all       Build both split-direct halves: left + right (default)
  left      Build the left/central half (cornix_left + cornix_indicator)
  right     Build the right/peripheral half (cornix_right + cornix_indicator)
  ph_left   Build the dongle-mode left peripheral (cornix_ph_left + cornix_indicator)
  reset     Build the shared settings_reset image for both halves
  --update  Re-run `west update` for ZMK's dependencies before building

ZMK itself is checked out at the revision pinned in config/west.yml (the
indicator shield links against ZMK-internal symbols), so local builds match CI.
EOF
}

for arg in "$@"; do
    case "$arg" in
    all | left | right | ph_left | reset)
        TARGET="$arg"
        ;;
    --update)
        UPDATE=1
        ;;
    -h | --help)
        usage
        exit 0
        ;;
    *)
        echo "Unknown argument: $arg" >&2
        usage >&2
        exit 2
        ;;
    esac
done

docker_ready() {
    docker info >/dev/null 2>&1
}

start_docker() {
    if docker_ready; then
        return
    fi

    if command -v open >/dev/null 2>&1 && open -Ra OrbStack >/dev/null 2>&1; then
        echo "Starting OrbStack..."
        open -ga OrbStack
    elif command -v open >/dev/null 2>&1 && open -Ra Docker >/dev/null 2>&1; then
        echo "Starting Docker Desktop..."
        open -ga Docker
    else
        echo "Docker is not running. Start Docker and try again." >&2
        exit 1
    fi

    for _ in $(seq 1 60); do
        if docker_ready; then
            return
        fi
        sleep 1
    done

    echo "Docker did not become ready within 60 seconds." >&2
    exit 1
}

# Same extraction as the pin-check job in .github/workflows/build.yml.
ZMK_REV="$(awk '$1 == "-" && $2 == "name:" && $3 == "zmk" {found=1} found && $1 == "revision:" {print $2; exit}' "$ROOT_DIR/config/west.yml")"
if [[ ! "$ZMK_REV" =~ ^[0-9a-f]{40}$ ]]; then
    echo "Could not read the pinned ZMK revision from config/west.yml (got '${ZMK_REV}')." >&2
    exit 1
fi

start_docker
mkdir -p "$WORKSPACE_DIR" "$FIRMWARE_DIR"

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    docker pull "$IMAGE"
fi

docker run --rm -i \
    -v "$ROOT_DIR:/config:ro" \
    -v "$WORKSPACE_DIR:/work" \
    -w /work \
    "$IMAGE" \
    bash -s -- "$TARGET" "$UPDATE" "$ZMK_REV" <<'CONTAINER_SCRIPT'
set -euo pipefail

target="$1"
update="$2"
zmk_rev="$3"
initialized=0

if [[ ! -d /work/zmk/.git ]]; then
    git init -q /work/zmk
    git -C /work/zmk remote add origin https://github.com/zmkfirmware/zmk.git
fi

cd /work/zmk

if [[ "$(git rev-parse -q --verify HEAD || true)" != "$zmk_rev" ]]; then
    echo "Checking out ZMK $zmk_rev..."
    git fetch --depth 1 origin "$zmk_rev"
    git checkout -q --detach FETCH_HEAD
    initialized=1
fi

if [[ ! -d .west ]]; then
    west init -l app
    initialized=1
fi

if [[ "$initialized" == "1" || "$update" == "1" ]]; then
    west update -o=--depth=1 -n
    west zephyr-export
fi

cd app

build_left() {
    west build -p auto -d build/cornix-left -b cornix_left -- \
        -DSHIELD=cornix_indicator \
        -DZMK_CONFIG=/config/config \
        -DZMK_EXTRA_MODULES=/config
}

build_right() {
    west build -p auto -d build/cornix-right -b cornix_right -- \
        -DSHIELD=cornix_indicator \
        -DZMK_CONFIG=/config/config \
        -DZMK_EXTRA_MODULES=/config
}

build_ph_left() {
    west build -p auto -d build/cornix-ph-left -b cornix_ph_left -- \
        -DSHIELD=cornix_indicator \
        -DZMK_CONFIG=/config/config \
        -DZMK_EXTRA_MODULES=/config
}

build_reset() {
    west build -p auto -d build/cornix-reset -b cornix_left -- \
        -DSHIELD=settings_reset \
        -DZMK_CONFIG=/config/config \
        -DZMK_EXTRA_MODULES=/config
}

case "$target" in
left)
    build_left
    ;;
right)
    build_right
    ;;
ph_left)
    build_ph_left
    ;;
reset)
    build_reset
    ;;
all)
    build_left
    build_right
    ;;
esac
CONTAINER_SCRIPT

if [[ "$TARGET" == "all" || "$TARGET" == "left" ]]; then
    cp "$WORKSPACE_DIR/zmk/app/build/cornix-left/zephyr/zmk.uf2" \
        "$FIRMWARE_DIR/cornix_left_central_usb_ble_nosd.uf2"
    echo "Built: firmware/cornix_left_central_usb_ble_nosd.uf2"
fi

if [[ "$TARGET" == "all" || "$TARGET" == "right" ]]; then
    cp "$WORKSPACE_DIR/zmk/app/build/cornix-right/zephyr/zmk.uf2" \
        "$FIRMWARE_DIR/cornix_right_peripheral_nosd.uf2"
    echo "Built: firmware/cornix_right_peripheral_nosd.uf2"
fi

if [[ "$TARGET" == "ph_left" ]]; then
    cp "$WORKSPACE_DIR/zmk/app/build/cornix-ph-left/zephyr/zmk.uf2" \
        "$FIRMWARE_DIR/cornix_left_dongle_peripheral_nosd.uf2"
    echo "Built: firmware/cornix_left_dongle_peripheral_nosd.uf2"
fi

if [[ "$TARGET" == "reset" ]]; then
    cp "$WORKSPACE_DIR/zmk/app/build/cornix-reset/zephyr/zmk.uf2" \
        "$FIRMWARE_DIR/cornix_settings_reset.uf2"
    echo "Built: firmware/cornix_settings_reset.uf2"
fi
