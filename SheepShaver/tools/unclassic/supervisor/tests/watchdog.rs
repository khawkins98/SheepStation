use std::io::{BufRead, BufReader};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

#[test]
fn abrupt_owner_death_reaps_dummy_vm() {
    // The owner holds the only writer. Its SIGKILL must close the pipe
    // even though the dummy VM has a separate, live serial input.
    let mut owner = Command::new("/bin/sleep")
        .arg("30")
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut watcher = Command::new(env!("CARGO_BIN_EXE_uc-supervisor"))
        .args([
            "--watch-qemu",
            "/bin/sh",
            "-c",
            "echo $$; exec /bin/sleep 30",
        ])
        .stdin(owner.stdout.take().unwrap())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut line = String::new();
    BufReader::new(watcher.stdout.take().unwrap())
        .read_line(&mut line)
        .unwrap();
    let pid: libc::pid_t = line.trim().parse().unwrap();
    assert!(watcher.try_wait().unwrap().is_none());
    owner.kill().unwrap();
    owner.wait().unwrap();
    let deadline = Instant::now() + Duration::from_secs(5);
    while watcher.try_wait().unwrap().is_none() {
        assert!(Instant::now() < deadline);
        std::thread::sleep(Duration::from_millis(20));
    }
    assert!(watcher.wait().unwrap().success());
    assert_eq!(unsafe { libc::kill(pid, 0) }, -1);
    assert_eq!(
        std::io::Error::last_os_error().raw_os_error(),
        Some(libc::ESRCH)
    );
}
