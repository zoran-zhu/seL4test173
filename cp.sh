docker cp seL4_loong:/root/sel4test-realhd202503/build/images/sel4test-driver-image-loongarch-3A5000 /Volumes/UEFI/seL4-Image-LoongArch

# register seL4_Word msg0 asm("a2") = *in_out_mr0;
# register seL4_Word msg1 asm("a3") = *in_out_mr1;
# register seL4_Word msg2 asm("a4") = *in_out_mr2;
# register seL4_Word msg3 asm("a5") = *in_out_mr3;