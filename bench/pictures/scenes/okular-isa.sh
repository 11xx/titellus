set=check class=document size=2560x1440 scale=1 theme=light manager=icewm
fonts='Open Sans;FreeSerif;Fira Code;hintslight;none'
programs='okular poppler'
shows='risc-v https://github.com/riscv/riscv-isa-manual/releases/tag/riscv-isa-release-2c95522-2026-12-21 CC BY 4.0'
scene() {
    cp /material/check-isa.pdf ~/isa.pdf
    okular -style fusion -p 24 ~/isa.pdf &
    place Okular 0 0 2560 1440; sleep 6
}
