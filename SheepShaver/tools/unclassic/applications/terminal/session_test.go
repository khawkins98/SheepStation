package main

import (
	"reflect"
	"strings"
	"testing"
)

func TestSession(t *testing.T) {
	for _, bash := range []bool{false, true} {
		shell, plain := session(bash, false)
		shared, guide := session(bash, true)
		if shell.Dir != "/home/termapp" || shared.Dir != shell.Dir ||
			!reflect.DeepEqual(shell.Args, shared.Args) || !reflect.DeepEqual(shell.Env, shared.Env) {
			t.Fatal("sharing changed shell authority")
		}
		if strings.Contains(plain, "/mac") || !strings.Contains(guide, "Volume Sharing") ||
			!strings.Contains(guide, "ls /mac") || !strings.Contains(guide, "persist") {
			t.Fatal("sharing guide must match profile and warn about writes")
		}
		for _, line := range strings.Split(guide, "\r\n") {
			if len(line) >= 80 || strings.IndexFunc(line, func(r rune) bool { return r < 32 || r > 126 }) >= 0 {
				t.Fatalf("line does not fit ASCII screen: %q", line)
			}
		}
		env := strings.Join(shell.Env, "\n")
		if strings.Contains(env, "/mac") || strings.Contains(env, "BASH_ENV=") ||
			strings.Contains(plain, "Command-R") != bash {
			t.Fatal("unexpected startup environment or editing instructions")
		}
		if bash {
			if !reflect.DeepEqual(shell.Args, []string{"/bin/bash", "--noprofile", "--norc", "-i"}) ||
				!strings.Contains(env, "INPUTRC=/shell/inputrc\n") || !strings.Contains(env, "HISTFILE=/dev/null\n") {
				t.Fatal("unapproved Bash configuration")
			}
		} else if !reflect.DeepEqual(shell.Args, []string{"/bin/ash", "-i"}) || strings.Contains(env, "INPUTRC=") {
			t.Fatal("expected stock ash fallback")
		}
	}
}

func TestManagedHome(t *testing.T) {
	for _, bash := range []bool{false, true} {
		shell, greeting := homeSession(bash, true, "/tmp/terminal-example")
		if shell.Dir != "/tmp/terminal-example" || shell.Env[0] != "HOME="+shell.Dir || !strings.Contains(greeting, "fresh home") || !strings.Contains(greeting, "Volume Sharing") {
			t.Fatal("managed home or guidance missing")
		}
	}
}
