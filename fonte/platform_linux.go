package main

import (
	"fmt"
	"os"
)

func alert(s string)        { fmt.Println(s) }
func launch(s string) error { fmt.Println(s); select {} }
func pick() string          { return os.Getenv("TEST_VIDEO") }
