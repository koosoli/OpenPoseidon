//! Grove Studio appends these lines to its own app log; the headless generator writes them to stderr.
pub fn log(message: impl AsRef<str>) {
    eprintln!("grove-gen: {}", message.as_ref());
}
