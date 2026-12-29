"""The PC version that compares scene_walk.c and drawn_objects.c with the original (build/boot/boot_check), then the usual one.
Run it with P2_BOOT=.../build/boot/boot_check python tools/boot.py --no-build; the log has lines CHECK scene walk and CHECK drawn objects."""
import sys
sys.path.insert(0, 'tools')
import boot
if __name__ == '__main__':
    boot.WRAPPED = (*boot.WRAPPED, 'sub_9845EE60')       # scene_walk.c looks at what the original draws an object with
    usual = boot.WRAPPED[:-1]
    boot.build(target=boot.OUT / 'boot_check', host_options=("-DP2_SCENE_CHECK_BUILD", "-DLINE_CHECK_CHECK"))
    boot.WRAPPED = usual
    boot.build()
