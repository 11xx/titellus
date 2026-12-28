set=held class=code size=2880x1800 scale=2 theme=dark manager=xfwm4
fonts='Adwaita Sans;Nimbus Roman;Adwaita Mono;hintnone;none'
programs='gedit'
shows='fd https://github.com/sharkdp/fd MIT or Apache-2.0'
scene() {
    cp -r /material/held-fd ~/fd
    gedit ~/fd/src/main.rs +120 & place gedit 0 0 2880 1800; sleep 4
}
