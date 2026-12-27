cmake_minimum_required(VERSION 3.16)
project(GuestGestureProbe C)

# Pure public Toolbox + libc fixture (zero SheepStation testbench headers,
# zero 0xfe67 EmulOp stubs, zero AppleBridge or Guest Agent dependencies).
add_application(GuestGestureProbe
    guest_gesture_probe.c
    guest_gesture_probe.r
    TYPE APPL
    CREATOR NSGP
)
target_compile_options(GuestGestureProbe PRIVATE -Wall -Wextra -Werror)
