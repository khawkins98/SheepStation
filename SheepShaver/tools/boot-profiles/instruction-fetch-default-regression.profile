# Dynamic #1080 regression: the shipping fetch configuration must survive the
# host-nested 68k execute boundary without entering either canonical lane.
INHERIT=heavy-finder
ENV='NS_GUEST_INSTRUCTION_MMU=0 NS_GUEST_INSTRUCTION_A64=0'
ABSENT='[GUEST-IJIT];;[GUEST-ISI]'
REACHED='[READY]'
