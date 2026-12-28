set=tune class=code size=1920x1080 scale=1 theme=light manager=openbox
fonts='DejaVu Sans;DejaVu Serif;DejaVu Sans Mono;hintfull;rgb'
programs='konsole gcc'
shows='jq https://github.com/jqlang/jq MIT'
scene() {
    cp -r /material/tune-jq ~/jq; cd ~/jq
    mkdir -p ~/.local/share/konsole
    printf '[Appearance]\nColorScheme=BlackOnWhite\nFont=DejaVu Sans Mono,10,-1,5,50,0,0,0,0,0\n[General]\nName=p\nParent=FALLBACK/\n' > ~/.local/share/konsole/p.profile
    printf '[Desktop Entry]\nDefaultProfile=p.profile\n' > ~/.config/konsolerc
    konsole --hold -e bash -c 'sleep 3; gcc -std=c99 -Wall -Wextra -Wconversion -Wshadow -fdiagnostics-color=always -fsyntax-only -Isrc -D_GNU_SOURCE src/jv_unicode.c src/util.c src/jv_alloc.c 2>&1 | head -150' &
    place konsole 0 0 1920 1080; sleep 5
}
