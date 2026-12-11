#if defined(_WIN32)
.section .rdata, "dr"
#else
.section .rodata, "a"
#endif

.balign 16
.global g_mod_cons_srv_start
.global g_mod_cons_srv_end
g_mod_cons_srv_start:
    .incbin "cons-srv.elf"
g_mod_cons_srv_end:

.balign 16
.global g_mod_blk_srv_start
.global g_mod_blk_srv_end
g_mod_blk_srv_start:
    .incbin "blk-srv.elf"
g_mod_blk_srv_end:

.balign 16
.global g_mod_fs_srv_start
.global g_mod_fs_srv_end
g_mod_fs_srv_start:
    .incbin "fs-srv.elf"
g_mod_fs_srv_end:

.balign 16
.global g_mod_net_srv_start
.global g_mod_net_srv_end
g_mod_net_srv_start:
    .incbin "net-srv.elf"
g_mod_net_srv_end:

.balign 16
.global g_mod_hello_start
.global g_mod_hello_end
g_mod_hello_start:
    .incbin "hello.elf"
g_mod_hello_end:

.balign 16
.global g_mod_sh_start
.global g_mod_sh_end
g_mod_sh_start:
    .incbin "sh.elf"
g_mod_sh_end:

.balign 16
.global g_mod_tmpfs_srv_start
.global g_mod_tmpfs_srv_end
g_mod_tmpfs_srv_start:
    .incbin "tmpfs-srv.elf"
g_mod_tmpfs_srv_end:

.balign 16
.global g_mod_wc_start
.global g_mod_wc_end
g_mod_wc_start:
    .incbin "wc.elf"
g_mod_wc_end:

.balign 16
.global g_mod_init_start
.global g_mod_init_end
g_mod_init_start:
    .incbin "init.elf"
g_mod_init_end:

.balign 16
.global g_mod_grep_start
.global g_mod_grep_end
g_mod_grep_start:
    .incbin "grep.elf"
g_mod_grep_end:

.balign 16
.global g_mod_head_start
.global g_mod_head_end
g_mod_head_start:
    .incbin "head.elf"
g_mod_head_end:

.balign 16
.global g_mod_hexdump_start
.global g_mod_hexdump_end
g_mod_hexdump_start:
    .incbin "hexdump.elf"
g_mod_hexdump_end:

.balign 16
.global g_mod_httpd_start
.global g_mod_httpd_end
g_mod_httpd_start:
    .incbin "httpd.elf"
g_mod_httpd_end:

.balign 8
.global g_mod_rshd_start
.global g_mod_rshd_end
g_mod_rshd_start:
    .incbin "rshd.elf"
g_mod_rshd_end:

.balign 8
.global g_mod_tail_start
.global g_mod_tail_end
g_mod_tail_start:
    .incbin "tail.elf"
g_mod_tail_end:

.balign 8
.global g_mod_syslogd_start
.global g_mod_syslogd_end
g_mod_syslogd_start:
    .incbin "syslogd.elf"
g_mod_syslogd_end:

.balign 16
.global g_mod_nc_start
.global g_mod_nc_end
g_mod_nc_start:
    .incbin "nc.elf"
g_mod_nc_end:

.balign 16
.global g_mod_pietest_start
.global g_mod_pietest_end
g_mod_pietest_start:
    .incbin "pietest.elf"
g_mod_pietest_end:

.balign 16
.global g_mod_libctest_start
.global g_mod_libctest_end
g_mod_libctest_start:
    .incbin "libctest.elf"
g_mod_libctest_end:

.balign 16
.global g_mod_ext2_srv_start
.global g_mod_ext2_srv_end
g_mod_ext2_srv_start:
    .incbin "ext2-srv.elf"
g_mod_ext2_srv_end:

.balign 16
.global g_mod_devmgr_start
.global g_mod_devmgr_end
g_mod_devmgr_start:
    .incbin "devmgr.elf"
g_mod_devmgr_end:

.balign 16
.global g_mod_hid_srv_start
.global g_mod_hid_srv_end
g_mod_hid_srv_start:
    .incbin "hid-srv.elf"
g_mod_hid_srv_end:

.balign 16
.global g_mod_fb_srv_start
.global g_mod_fb_srv_end
g_mod_fb_srv_start:
    .incbin "fb-srv.elf"
g_mod_fb_srv_end:

.balign 16
.global g_mod_fbterm_start
.global g_mod_fbterm_end
g_mod_fbterm_start:
    .incbin "fbterm.elf"
g_mod_fbterm_end:

.balign 16
.global g_mod_e1000_drv_start
.global g_mod_e1000_drv_end
g_mod_e1000_drv_start:
    .incbin "e1000-drv.elf"
g_mod_e1000_drv_end:

.balign 16
.global g_mod_virtio_net_drv_start
.global g_mod_virtio_net_drv_end
g_mod_virtio_net_drv_start:
    .incbin "virtio-net-drv.elf"
g_mod_virtio_net_drv_end:

.balign 16
.global g_mod_virtio_blk_drv_start
.global g_mod_virtio_blk_drv_end
g_mod_virtio_blk_drv_start:
    .incbin "virtio-blk-drv.elf"
g_mod_virtio_blk_drv_end:

.balign 16
.global g_mod_ahci_drv_start
.global g_mod_ahci_drv_end
g_mod_ahci_drv_start:
    .incbin "ahci-drv.elf"
g_mod_ahci_drv_end:

.balign 16
.global g_mod_nvme_drv_start
.global g_mod_nvme_drv_end
g_mod_nvme_drv_start:
    .incbin "nvme-drv.elf"
g_mod_nvme_drv_end:
