set=check class=interface size=1440x900 scale=1 theme=light manager=icewm
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintfull;rgb' icons=elementary
programs='pcmanfm elementary-icons'
shows='zlib https://github.com/madler/zlib Zlib'
scene() {
    cp -r /material/check-zlib ~/zlib
    pcmanfm ~/zlib &
    place zlib 0 0 1440 900; sleep 3
}
