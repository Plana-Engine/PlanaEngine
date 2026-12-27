use plana_platform::build_info::BuildInfo;

#[test]
fn a_build_record_names_the_commit_and_whether_the_checkout_was_changed() {
    let info = BuildInfo::parse("1766800000\nabc123 changed\n");
    assert_eq!((info.commit.as_str(), info.dirty), ("abc123", true));
    let info = BuildInfo::parse("1766800000\nabc123 unchanged\n");
    assert_eq!((info.commit.as_str(), info.dirty), ("abc123", false));
    assert_eq!(BuildInfo::parse("").commit, "unknown");
}
