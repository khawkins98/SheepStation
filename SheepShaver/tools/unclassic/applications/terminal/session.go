package main

import "os/exec"

// A sharing profile changes the instructions only. Keep the executable,
// working directory and configuration independent of the selected disk.
func session(bash, sharing bool) (*exec.Cmd, string) {
	return homeSession(bash, sharing, "")
}

func homeSession(bash, sharing bool, home string) (*exec.Cmd, string) {
	cmd := exec.Command("/bin/ash", "-i")
	greeting := "Unclassic Terminal  /  Linux ARM64  /  Offline\r\n"
	if home == "" {
		home = "/home/termapp"
		greeting += "Home resets at shutdown. Quit ends this terminal. Do not enter secrets.\r\n\r\n"
	} else {
		greeting += "Quit ends all jobs. Reopen for a fresh home. Do not enter secrets.\r\n\r\n"
	}
	if bash {
		cmd = exec.Command("/bin/bash", "--noprofile", "--norc", "-i")
		greeting += "Bash   Tab completes a name. Type a prefix and press Up for a match.\r\n" +
			"       Command-R searches history. Control-G cancels. Command-L redraws.\r\n"
	}
	if sharing {
		greeting += "Mac    To use Mac files, share a disk in Volume Sharing. Try ls /mac.\r\n" +
			"       All Linux apps can change the entire disk. Writes can persist.\r\n" +
			"       Leave Volume Sharing open until transfers finish.\r\n"
	}
	cmd.Dir = home
	cmd.Env = []string{"HOME=" + cmd.Dir, "USER=termapp", "LOGNAME=termapp",
		"SHELL=" + cmd.Path, "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "TERM=vt100"}
	if bash {
		// Readline needs zero-width colour escapes for cursor placement.
		// Shorten long paths on the 80-column display and keep history in RAM.
		cmd.Env = append(cmd.Env, "INPUTRC=/shell/inputrc", "HISTFILE=/dev/null",
			"HISTCONTROL=ignoreboth", "HISTSIZE=500", "LC_ALL=C", "PROMPT_DIRTRIM=1",
			"PS1=\\[\\e[34m\\]linux \\w\\[\\e[0m\\] $ ")
	} else {
		cmd.Env = append(cmd.Env, "PS1=linux $ ")
	}
	return cmd, greeting + "\r\n"
}
