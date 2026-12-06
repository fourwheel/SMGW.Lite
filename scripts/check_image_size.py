# Fails the build if firmware.bin does not fit the app slot of the old default
# partition table (0x140000 = 1310720 bytes).
#
# min_spiffs.csv (1.966 MB slots) has been used since 1.2.5, but a partition
# table can only be changed over USB. Most field devices (2026-12: AB4, FL1-3,
# K12, N41, TA3, TA4, TE4, TE6, WP1, see the app= parameter in the access log)
# still have the old table. An image larger than their slot is refused by
# Update.begin() on the device - it does not brick, but the device can never
# pull an update again without a site visit. So no image may exceed the old
# slot, for either target.
import os

Import("env")

OLD_APP_SLOT = 0x140000


def check_image_size(source, target, env):
    path = target[0].get_abspath()
    size = os.path.getsize(path)
    headroom = OLD_APP_SLOT - size
    if headroom < 0:
        os.remove(path)  # so the oversized image cannot be released by mistake
        print("ERROR: firmware.bin is %d bytes, %d bytes over the old app slot (%d)."
              % (size, -headroom, OLD_APP_SLOT))
        print("       Devices with the old partition table could not install it.")
        env.Exit(1)
    print("Image size check: %d bytes, %d bytes (%.1f KB) below the old app slot (%d)."
          % (size, headroom, headroom / 1024.0, OLD_APP_SLOT))


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", check_image_size)
