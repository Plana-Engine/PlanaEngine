use std::fs;
use std::path::Path;

use plana_editor::git_checkout::read_git_checkout;

fn write(file: &Path, text: &str) {
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, text).unwrap();
}

#[test]
fn a_checkout_tells_its_repository_and_branch_from_its_files() {
    let root = tempfile::tempdir().unwrap();
    let folder = root.path().join("work");
    let scenes = folder.join("content/scenes");
    fs::create_dir_all(&scenes).unwrap();
    assert_eq!(read_git_checkout(&scenes), None);

    write(&folder.join(".git/HEAD"), "ref: refs/heads/feature/doors\n");
    let local = read_git_checkout(&scenes).unwrap();
    assert_eq!(local.repository, "work");
    assert_eq!(local.branch, "feature/doors");

    for address in [
        "https://example.com/owner/PlanaEngine.git",
        "https://example.com/owner/PlanaEngine/",
        "git@example.com:PlanaEngine.git",
        r"C:\repositories\PlanaEngine",
    ] {
        let config = format!(
            "[remote \"fork\"]\n\turl = https://example.com/other/fork.git\n\
             [remote \"origin\"]\r\n\turl = {address}\r\n[branch \"main\"]\n\tremote = origin\n"
        );
        write(&folder.join(".git/config"), &config);
        let checkout = read_git_checkout(&scenes).unwrap();
        assert_eq!(checkout.repository, "PlanaEngine", "{address}");
    }

    let commit = "0123456789abcdef0123456789abcdef01234567\n";
    write(&folder.join(".git/HEAD"), commit);
    assert_eq!(read_git_checkout(&scenes).unwrap().branch, "0123456");
}

#[test]
fn a_worktree_has_its_own_branch_and_the_name_of_the_repository() {
    let root = tempfile::tempdir().unwrap();
    let git = root.path().join("PlanaEngine/.git");
    let entry = git.join("worktrees/doors");
    let worktree = root.path().join("doors");
    write(&git.join("HEAD"), "ref: refs/heads/main\n");
    write(&entry.join("HEAD"), "ref: refs/heads/doors\n");
    write(&entry.join("commondir"), "../..\n");

    let whole = entry.to_str().unwrap();
    for address in [whole, "../PlanaEngine/.git/worktrees/doors"] {
        write(&worktree.join(".git"), &format!("gitdir: {address}\n"));
        let checkout = read_git_checkout(&worktree).unwrap();
        assert_eq!(checkout.repository, "PlanaEngine");
        assert_eq!(checkout.branch, "doors");
    }
}
