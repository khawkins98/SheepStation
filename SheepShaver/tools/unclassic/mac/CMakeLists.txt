cmake_minimum_required(VERSION 3.16)
project(Unclassic C)
add_application(Unclassic main.c frame.c unclassic.r TYPE APPL CREATOR UnCl)
target_compile_options(Unclassic PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(Unclassic AppearanceLib)

add_application(UnclassicTTY tty.c screen.c tty.r TYPE APPL CREATOR UcTy)
target_compile_options(UnclassicTTY PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(UnclassicTTY AppearanceLib)

add_application(UnclassicCalc calc.c calc_protocol.c calc.r TYPE APPL CREATOR UcCl)
target_compile_options(UnclassicCalc PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(UnclassicCalc AppearanceLib)

add_application(UnclassicWeb calc.c calc_protocol.c web.r TYPE APPL CREATOR UcWb)
target_compile_definitions(UnclassicWeb PRIVATE UNCLASSIC_WEB=1)
target_compile_options(UnclassicWeb PRIVATE -Wall -Wextra -Werror -O2)
target_link_libraries(UnclassicWeb AppearanceLib)
