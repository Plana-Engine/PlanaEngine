use std::process::{Command, Stdio};
use std::sync::{Arc, Mutex};
use std::{env, io};

use plana_core::logging::{self, Context, History, Level, LevelFilter};

/// Other tests of this program log at the same time, so each test looks only at messages of its own category.
fn read(
    history: &History,
    after: u64,
    least: Level,
    limit: usize,
    category: &str,
) -> Vec<(u64, String)> {
    let entries = history.read(after, least, limit).entries;
    entries
        .into_iter()
        .filter(|entry| entry.category == category)
        .map(|entry| (entry.sequence, entry.text))
        .collect()
}

#[test]
fn a_listener_hears_messages_with_their_context_until_it_is_dropped() {
    logging::start();
    let heard = Arc::new(Mutex::new(Vec::new()));
    let kept = heard.clone();
    let listening = logging::listen(move |message| {
        if message.category == "ListenerTest" {
            kept.lock()
                .unwrap()
                .push((message.level, message.text.to_owned(), message.context));
        }
    });
    let context = Context {
        system: "card_game.battle",
        tick: 7,
    };
    logging::in_context(
        context,
        || log::info!(target: "plana_listener_test", "hello {}", 42),
    );
    log::warn!(target: "plana_listener_test::part", "outside");
    drop(listening);
    log::error!(target: "plana_listener_test", "after");
    assert_eq!(
        *heard.lock().unwrap(),
        [
            (Level::Info, "hello 42".to_owned(), context),
            (Level::Warn, "outside".to_owned(), Context::default())
        ]
    );
}

#[test]
fn levels_are_set_per_category() {
    logging::set_category_level("LevelTest", LevelFilter::Debug);
    logging::set_category_level("QuietTest", LevelFilter::Error);
    let ((), lines) = logging::capture(|| {
        log::debug!(target: "plana_level_test", "level {}", 1);
        log::debug!(target: "plana_other_test", "other {}", 2);
        log::info!(target: "plana_other_test", "other {}", 3);
        log::warn!(target: "plana_quiet_test", "quiet {}", 4);
    });
    assert_eq!(
        lines,
        [
            (Level::Debug, "level 1".to_owned()),
            (Level::Info, "other 3".to_owned())
        ]
    );
}

#[test]
fn the_history_keeps_the_newest_messages_and_reads_only_what_is_new() {
    logging::start();
    let history = History::new(1000);
    let numbers = ["one", "two", "three"];
    log::info!(target: "plana_history_test", "{}", numbers[0]);
    log::warn!(target: "plana_history_test", "{}", numbers[1]);
    log::error!(target: "plana_history_test", "{}", numbers[2]);

    let all = read(&history, 0, Level::Trace, 1000, "HistoryTest");
    assert_eq!(
        all.iter().map(|(_, text)| &**text).collect::<Vec<_>>(),
        numbers
    );
    let problems = read(&history, 0, Level::Warn, 1000, "HistoryTest");
    assert_eq!(problems, all[1..]);
    assert_eq!(
        read(&history, all[1].0, Level::Trace, 1000, "HistoryTest"),
        all[2..]
    );
    assert!(history.count_after(0, Level::Error) >= 1 && history.last_sequence() >= all[2].0);
    assert_eq!(
        read(
            &history,
            history.last_sequence(),
            Level::Trace,
            1000,
            "HistoryTest"
        ),
        Vec::<(u64, String)>::new()
    );

    let entries = history.read(0, Level::Trace, 1000).entries;
    let source = |text| {
        &entries
            .iter()
            .find(|entry| entry.text == text)
            .unwrap()
            .source
    };
    assert_eq!(source("one"), "");
    assert!(source("two").starts_with("logging.rs:"));
}

#[test]
fn a_full_history_says_how_much_it_left_out() {
    logging::start();
    let history = History::new(3);
    (0..5).for_each(|number| log::warn!(target: "plana_full_test", "{number}"));
    // At every level: a message of another test may be one of the three.
    let part = history.read(0, Level::Trace, 1);
    assert_eq!((part.entries.len(), part.over_limit), (1, 2));
    assert!(part.evicted >= 2 && part.last_sequence >= 5);
}

#[test]
fn a_level_is_read_from_its_name() {
    assert_eq!(
        ["Warning", "error", "loud"].map(logging::parse_level),
        [Some(Level::Warn), Some(Level::Error), None]
    );
}

#[test]
fn a_program_goes_on_when_nobody_reads_its_log_any_more() {
    const NAME: &str = "logging::a_program_goes_on_when_nobody_reads_its_log_any_more";
    const IS_READER_GONE: &str = "PLANA_TEST_LOG_READER_IS_GONE";
    if env::var_os(IS_READER_GONE).is_some() {
        logging::start();
        // Until the other end of the pipe is closed.
        io::stdin().read_line(&mut String::new()).unwrap();
        log::error!(target: "plana_pipe_test", "nobody reads this");
        return;
    }
    let mut child = Command::new(env::current_exe().unwrap())
        .args(["--exact", NAME, "--nocapture"])
        .env(IS_READER_GONE, "1")
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    drop(child.stderr.take());
    drop(child.stdin.take());
    assert!(child.wait().unwrap().success());
}
