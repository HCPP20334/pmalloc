use strfast::{check_vt100, Color, Ct, Pos, String, StringFast, SSO_BUFFER, SSO_CAP};

#[test]
fn public_basic_api() {
    let mut s = String::new();
    assert!(s.is_empty());
    assert!(!s.is_heap());
    assert_eq!(s.capacity(), SSO_BUFFER);
    assert_eq!(SSO_CAP, SSO_BUFFER + 1);

    s += "hello";
    s.push_byte(b' ');
    s.push_str("world");
    assert_eq!(s, "hello world");
    assert_eq!(s.len(), 11);
    assert_eq!(s.size(), 11);
    assert_eq!(s.length(), 11);
    assert_eq!(s.c_str(), b"hello world\0");
    assert_eq!(s[0], b'h');

    let mut t: StringFast = String::from("hello world");
    t[0] = b'H';
    assert_eq!(t, "Hello world");
    assert_ne!(t, s);
}

#[test]
fn public_sso_and_heap_transitions() {
    let inline = String::with_fill(SSO_BUFFER, b'a');
    assert!(!inline.is_heap());
    assert_eq!(inline.capacity(), SSO_BUFFER);

    let mut grown = inline.clone();
    grown.push_byte(b'b');
    assert!(grown.is_heap());
    assert_eq!(grown.len(), SSO_BUFFER + 1);
    assert!(grown.capacity() >= grown.len());

    let mut shrunk = String::with_capacity(SSO_BUFFER + 50);
    assert!(shrunk.is_heap());
    shrunk.push_str("tiny");
    shrunk.shrink_to_fit();
    assert!(!shrunk.is_heap());
    assert_eq!(shrunk, "tiny");
    assert_eq!(shrunk.capacity(), SSO_BUFFER);

    let mut resized = String::from("abc");
    resized.resize(SSO_BUFFER + 5);
    assert!(resized.is_heap());
    assert_eq!(&resized.as_bytes()[..3], b"abc");
    assert!(resized.as_bytes()[3..].iter().all(|&b| b == 0));
    resized.clear();
    assert!(resized.is_empty());
    assert!(resized.is_heap());
}

#[test]
fn public_search_and_mark() {
    let hay = String::from("the quick brown fox jumps over the lazy dog");
    let p = hay.index_str(&String::from("brown"));
    assert_eq!(p, Pos::new(10, 15));
    assert_eq!(p.get(0), 10);
    assert_eq!(p.get(1), 15);
    assert_eq!(hay.index("the"), Pos::new(0, 3));
    assert_eq!(hay.index("missing"), Pos::new(-1, -1));
    assert_eq!(hay.index(""), Pos::new(-1, -1));
    assert_eq!(hay.index("dog!"), Pos::new(-1, -1));
    assert_eq!(hay.index("dog"), Pos::new(40, 43));

    assert!(!strfast::is_colored_buffer());
    assert_eq!(
        hay.mark(Pos::new(10, 15)),
        "the quick [brown] fox jumps over the lazy dog"
    );
    assert_eq!(
        hay.mark(Pos::new(100, 110)),
        "the quick brown fox jumps over the lazy dog"
    );
}

#[test]
fn public_color_and_misc() {
    let c = Color::new(1, 2, 3);
    let alias: Ct = c;
    assert_eq!((alias.r, alias.g, alias.b), (1, 2, 3));
    assert_eq!(Color::default(), Color::new(0, 0, 0));

    // Colored output flag is off by default in this test binary.
    assert!(!strfast::colors_on());
    assert!(String::push_color_rgba(c).is_empty());
    assert!(String::color_end().is_empty());
    String::collect();
    let _ = check_vt100();
}
