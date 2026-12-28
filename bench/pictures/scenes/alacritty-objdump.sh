set=check class=code size=1920x1080 scale=1 theme=dark manager=icewm
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintslight;none'
programs='alacritty binutils'
shows='zlib https://github.com/madler/zlib Zlib'
scene() {
    cp -r /material/check-zlib ~/zlib; cd ~/zlib
    gcc -O2 -g -c -o inflate.o inffast.c
    alacritty -T term -o 'font.normal.family="Liberation Mono"' -o font.size=10.5 -o 'colors.primary.background="#282c34"' -o 'colors.primary.foreground="#abb2bf"' \
        -e bash -c 'sleep 4; objdump -d -S --disassembler-color=extended inflate.o | sed -n 60,115p; sleep 99' &
    place term 0 0 1920 1080; sleep 5
}
