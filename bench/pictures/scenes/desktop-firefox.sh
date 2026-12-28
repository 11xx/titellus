set=tune class=desktop size=1920x1080 scale=1 theme=light manager=openbox net=1 limit=100
fonts='DejaVu Sans;DejaVu Serif;DejaVu Sans Mono;hintfull;rgb'
programs='firefox xterm git'
shows='python https://docs.python.org/3/tutorial/datastructures.html PSF licence (the text); pictures on the page have their own licences
jq https://github.com/jqlang/jq MIT
gnome https://gitlab.gnome.org/GNOME/gnome-backgrounds CC BY-SA 3.0'
scene() {
    paper /usr/share/backgrounds/gnome/fold-l.jxl
    mkdir ~/profile; cp /scripts/firefox.js ~/profile/user.js
    firefox --no-remote --profile ~/profile https://docs.python.org/3/tutorial/datastructures.html &
    place 'Data Structures.*Mozilla Firefox' 60 40 1400 960
    cd /material/tune-jq
    xterm -T term -fa 'DejaVu Sans Mono' -fs 9 -bg white -fg black -e bash -c 'sleep 2; git -c safe.directory="*" --no-pager diff --color HEAD~3 HEAD | head -46; sleep 99' &
    place term 1120 420 760 620; sleep 14
}
