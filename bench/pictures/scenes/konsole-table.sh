set=tune class=code size=1440x900 scale=1 theme=dark manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='konsole coreutils ripgrep'
shows='flask https://github.com/pallets/flask BSD-3-Clause'
scene() {
    cp -r /material/tune-flask ~/flask; cd ~/flask
    konsole --hold -e bash -c 'sleep 3; ls -la --color=always src/flask; wc -l src/flask/*.py | sort -rn | head -12; rg --color=always -n "def .*request" src/flask | head -26' &
    place konsole 60 40 1300 820; sleep 5
}
