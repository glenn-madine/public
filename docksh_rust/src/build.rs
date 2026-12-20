// Build script for Docker Shell.
//
// Stamps today's local date into the binary as the BUILD_DATE environment
// variable, read in main.rs with env!("BUILD_DATE"). Cargo re-runs this script
// whenever a file in the package changes, so every rebuild after an edit gets
// the current date, and an unchanged build keeps the date it was built on.

fn main() {
    let date = chrono::Local::now().format("%Y-%m-%d");
    println!("cargo:rustc-env=BUILD_DATE={date}");
}
