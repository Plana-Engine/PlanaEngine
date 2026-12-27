/// Tells the second click on a thing from the first.
#[derive(Clone, Debug, Default)]
pub struct DoubleClick {
    last: Option<(String, f64)>,
}

impl DoubleClick {
    /// Called at every click. Returns whether it is the second one on this thing.
    pub fn click(&mut self, thing: &str, now_sec: f64) -> bool {
        const LONGEST_SEC: f64 = 0.5;
        let is_second = self
            .last
            .take()
            .is_some_and(|(clicked, at)| clicked == thing && now_sec - at <= LONGEST_SEC);
        if !is_second {
            self.last = Some((thing.to_owned(), now_sec));
        }
        is_second
    }
}
