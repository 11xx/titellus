set=tune class=code size=2560x1440 scale=1 theme=dark manager=openbox
fonts='Noto Sans;Noto Serif;Source Code Pro;hintslight;none'
programs='emacs'
shows='flask https://github.com/pallets/flask BSD-3-Clause'
scene() {
    cp -r /material/tune-flask ~/flask; cd ~/flask
    emacs -Q --eval "(progn (setq inhibit-startup-screen t) (load-theme 'modus-vivendi t) (set-face-attribute 'default nil :family \"Source Code Pro\" :height 110) (global-display-line-numbers-mode) (setq frame-title-format \"editor\") (find-file \"~/flask/src/flask/app.py\") (goto-line 300) (split-window-right) (other-window 1) (find-file \"~/flask/src/flask/cli.py\") (goto-line 120) (split-window-below) (other-window 1) (dired \"~/flask/src/flask\"))" &
    place editor 0 0 2560 1440; sleep 6
}
