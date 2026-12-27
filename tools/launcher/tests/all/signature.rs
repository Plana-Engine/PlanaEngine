use plana_launcher::signature::{RELEASE_PUBLIC_KEY, is_signature_valid};

#[test]
fn only_a_text_that_our_key_signed_counts_as_ours() {
    // Made with OpenSSL, for a key that was thrown away.
    let key = "RUNTMSAAAAAsOgsnyixqp1lhaX/w+aYO0KsLY+gaScUjn68CP9b7EC9++HNZVhnGJrA6PoQW6GFEnp0ChSQm4Ff9wm51AAkf";
    let signature = "zeYzH1pZt1Va9xSYb1b1K20Lw0+XBLnf8iPI4O4Efb2RJq9WZoYOieFzwD6m32Zqx+bl0MJeLMLhePqaIU/o6g==\r\n";
    let text = r#"{"version": "1"}"#;
    assert!(is_signature_valid(text, signature, key));
    assert!(!is_signature_valid(r#"{"version": "2"}"#, signature, key));
    for wrong in ["", "not base64!", key] {
        assert!(!is_signature_valid(text, wrong, key), "{wrong}");
    }
    assert!(!is_signature_valid(text, signature, ""));
    assert!(!is_signature_valid(text, signature, RELEASE_PUBLIC_KEY));
}
