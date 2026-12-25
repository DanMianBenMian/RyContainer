.section .data,"dw"
.global kc_start
.global kc_end
kc_start:
.incbin "D:/ipsw_27b2/kernel/kernel.macho/kernelcache.release.ipad13pb.decompressed"
kc_end:
