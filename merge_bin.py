Import("env")
import subprocess
import os

def merge_bins(source, target, env):
    build_dir = env.subst("$BUILD_DIR")
    esptool = os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py")
    python = os.path.expanduser("~/.platformio/penv/bin/python")
    
    cmd = [
        python, esptool,
        "--chip", "esp32",
        "merge_bin",
        "-o", os.path.join(build_dir, "merged.bin"),
        "--flash_mode", "dio",
        "--flash_freq", "40m",
        "--flash_size", "8MB",
        "0x1000",    os.path.join(build_dir, "bootloader.bin"),
        "0x8000",    os.path.join(build_dir, "partitions.bin"),
        "0x10000",   os.path.join(build_dir, "firmware.bin"),
        "0x290000",  os.path.join(build_dir, "littlefs.bin"),
    ]
    
    print("Merging binaries into merged.bin...")
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print("merge_bin failed:", result.stderr)
    else:
        print("merged.bin created successfully!")

env.AddPostAction("$BUILD_DIR/firmware.bin", merge_bins)