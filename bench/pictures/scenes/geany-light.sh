set=check class=code size=1920x1080 scale=1 theme=light manager=icewm
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintfull;rgb'
programs='geany'
shows='zlib https://github.com/madler/zlib Zlib'
scene() {
    cp -r /material/check-zlib ~/zlib
    geany -i ~/zlib/zlib.h ~/zlib/trees.c ~/zlib/inflate.c:640 &
    place geany 0 0 1920 1080; sleep 3
}
