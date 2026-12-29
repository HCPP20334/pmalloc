use strfast::{colors_on, is_colored_buffer, set_colored_buffer, Color, String};

// Kept in its own integration-test binary: this is the only test that mutates the
// process-wide colored-buffer flag, so parallel tests cannot observe it half-way.
#[test]
fn colored_buffer_flag_and_color_helpers() {
    set_colored_buffer(false);
    assert!(!is_colored_buffer());
    assert!(!colors_on());
    assert!(String::push_color_rgba(Color::new(1, 2, 3)).is_empty());
    assert!(String::color_end().is_empty());
    assert_eq!(String::from("abc").mark(strfast::Pos::new(1, 2)), "a[b]c");

    set_colored_buffer(true);
    assert!(is_colored_buffer());

    let colored = colors_on();
    let seq = String::push_color_rgba(Color::new(255, 0, 130));
    let end = String::color_end();
    let marked = String::from("abc").mark(strfast::Pos::new(1, 2));

    if colored {
        assert_eq!(
            seq.as_bytes(),
            b"\x1b[38;2;255;255;255m\x1b[48;2;255;0;130m"
        );
        assert_eq!(end.as_bytes(), b"\x1b[0m");
        let mut expected = Vec::new();
        expected.extend_from_slice(seq.as_bytes());
        expected.extend_from_slice(b"[");
        expected.extend_from_slice(b"\x1b[0m");
        expected.extend_from_slice(b"b");
        expected.extend_from_slice(seq.as_bytes());
        expected.extend_from_slice(b"]");
        expected.extend_from_slice(b"\x1b[0m");
        let mut plain = String::from("a");
        plain.push_bytes(&expected);
        plain.push_str("c");
        assert_eq!(marked.as_bytes(), plain.as_bytes());
    } else {
        assert!(seq.is_empty());
        assert!(end.is_empty());
        assert_eq!(marked, "a[b]c");
    }

    set_colored_buffer(false);
    assert!(!colors_on());
    assert!(String::push_color_rgba(Color::new(255, 0, 130)).is_empty());
}
