set=tune class=code size=2880x1800 scale=2 theme=light manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='emacs'
shows='flask https://github.com/pallets/flask BSD-3-Clause'
scene() {
    cp -r /material/tune-flask ~/flask; cd ~/flask
    emacs -Q --eval "(progn (setq inhibit-startup-screen t) (set-face-attribute 'default nil :family \"Hack\" :height 220) (setq frame-title-format \"editor\"))" \
        src/flask/sansio/scaffold.py --eval '(goto-line 220)' &
    place editor 0 0 2880 1800; sleep 6
}
