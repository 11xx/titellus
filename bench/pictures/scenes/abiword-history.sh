set=check class=interface size=1920x1080 scale=1 theme=light manager=icewm
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintfull;rgb'
programs='abiword'
shows='express https://github.com/expressjs/express MIT'
scene() {
    cp /material/check-express/History.md ~/history.txt
    abiword ~/history.txt & place abiword 0 0 1920 1080; sleep 4
}
