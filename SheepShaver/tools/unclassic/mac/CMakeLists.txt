cmake_minimum_required(VERSION 3.16)
project(Unclassic C)
add_application(Unclassic main.c frame.c unclassic.r TYPE APPL CREATOR UnCl)
target_compile_options(Unclassic PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(Unclassic AppearanceLib)

add_application(UnclassicTTY tty.c screen.c tty.r TYPE APPL CREATOR UcTy)
target_compile_options(UnclassicTTY PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(UnclassicTTY AppearanceLib)
