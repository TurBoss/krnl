.section .rdata, "dr"
.balign 16
.global g_user_blob_start
.global g_user_blob_end

g_user_blob_start:
    .incbin "build/x86_64-efi/user/hello.bin"
g_user_blob_end:
