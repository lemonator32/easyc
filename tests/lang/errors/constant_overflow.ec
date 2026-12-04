// Constant expressions are checked at load time.

const int BIG = 2147483647 + 1;   // error: 3:17 integer constant 2147483648 does not fit in 'int'
int arr[0];                       // error: 4:9 array size must be positive

int main() {
    int a[3];
    a[3] = 1;                     // error: 8:7 index 3 is out of range for 'int[3]'
    int z = 1 / 0;                // error: 9:13 division by zero in constant expression
    byte b = (byte)256;           // error: 10:14 constant 256 does not fit in 'byte'
    return 0;
}
