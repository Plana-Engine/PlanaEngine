use plana_gameplay::view_text::{percent, percent_number, pixels, with_commas};

#[test]
fn values_become_the_texts_and_lengths_of_a_screen() {
    assert_eq!(percent(0.8), "80.0%");
    assert_eq!(percent_number(0.996), "100");
    assert_eq!(pixels(-12.5), "-12.5px");
}

#[test]
fn a_comma_comes_before_every_third_digit() {
    let texts = [0, 999, 1_000, 12_480, 1_234_567].map(with_commas);
    assert_eq!(texts, ["0", "999", "1,000", "12,480", "1,234,567"]);
}
