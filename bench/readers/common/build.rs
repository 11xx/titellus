fn main() {
    println!("cargo::rerun-if-changed=../../boxes.c");
    println!("cargo::rerun-if-changed=../../boxes.h");
    cc::Build::new().file("../../boxes.c").std("c11").compile("boxes");
}
