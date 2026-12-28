set=held class=interface size=2560x1440 scale=1 theme=light manager=xfwm4 limit=90
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='audacity'
shows=''
scene() {
    ffmpeg -loglevel error -f lavfi -i "aevalsrc='0.6*sin(2*PI*t*(200+90*sin(t)))*sin(t/3)|0.4*sin(880*PI*t)*abs(sin(3*t))+0.05*(random(0)-0.5)':d=40" ~/sound.wav
    mkdir -p ~/.config/audacity ~/.audacity-data
    printf 'NewPrefsInitialized=1\n[GUI]\nShowSplashScreen=0\n[Update]\nDefaultUpdatesChecking=0\nUpdateNoticeShown=1\n[Version]\nMajor=3\nMinor=7\n' | tee ~/.config/audacity/audacity.cfg > ~/.audacity-data/audacity.cfg
    export LV2_PATH=/tmp/none LADSPA_PATH=/tmp/none VST_PATH=/tmp/none VST3_PATH=/tmp/none
    audacity ~/sound.wav & sleep 33; wmctrl -c "New Plugins"; sleep 2; wmctrl -c Welcome; sleep 1
    place sound 0 0 2560 1440; sleep 3
}
