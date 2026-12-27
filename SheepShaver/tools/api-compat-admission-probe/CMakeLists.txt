cmake_minimum_required(VERSION 3.16)
project(AnchorBContractProbe C)

# Standalone clean-room PowerPC Mac OS 9 application: no Guest Tools or
# testbench headers, no emulator opcodes, and no host-signature probes.
add_application(AnchorBContractProbe
    anchor_b_contract_probe.c
    anchor_b_contract_probe.r
    TYPE APPL
    CREATOR NSAB
)
target_compile_options(AnchorBContractProbe PRIVATE -Wall -Wextra -Werror)
