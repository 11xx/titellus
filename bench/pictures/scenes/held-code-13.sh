set=held class=code size=2560x1440 scale=1 theme=light manager=xfwm4
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='kate'
shows='fd https://github.com/sharkdp/fd MIT or Apache-2.0'
scene() {
    cp -r /material/held-fd ~/fd; cd ~/fd
    printf '[KTextEditor Renderer]\nText Font=IBM Plex Mono,11,-1,5,400,0,0,0,0,0,0,0,0,0,0,1\n' > ~/.config/katerc
    kate -style fusion -l 200 src/exec/mod.rs src/cli.rs & place Kate 0 0 2560 1440; sleep 5
}
