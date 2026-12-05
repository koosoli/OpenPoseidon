//! `grove-gen`: Grove Studio's headless game export (`grove-studio --headless --lod game ...`), same options.
fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.iter().any(|a| a == "--version") {
        println!("grove-gen {} ({})", env!("CARGO_PKG_VERSION"), grove_gen::agent::GENERATOR);
        return;
    }
    if args.is_empty() || args.iter().any(|a| a == "--help" || a == "-h") {
        println!("{}", grove_gen::agent::HELP);
        return;
    }
    if let Err(e) = grove_gen::agent::headless(&args) {
        eprintln!("grove-gen: {e}");
        std::process::exit(1)
    }
}
