use std::process::Command;

#[test]
fn mesa_is_exported_from_its_pin_and_patched() {
    let script = concat!(env!("CARGO_MANIFEST_DIR"), "/../../tests/prepare-mesa.sh");
    let ran = Command::new("bash").arg(script).output().unwrap();
    let said = String::from_utf8_lossy(&ran.stderr);
    assert!(ran.status.success(), "{said}");
}
