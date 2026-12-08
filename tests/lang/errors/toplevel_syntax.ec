// Syntax errors in top-level code.

export print("y");          // error: 3:8 only declarations can be exported
helper(1) {                 // error: 4:1 expected a declaration; functions need a return type
}
print("ok");
