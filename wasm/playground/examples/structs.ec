// Structs, pointers and dynamic arrays. Pointers are checked: no arithmetic,
// and dereferencing NULL is an error instead of undefined behavior.

struct Account {
    string owner;
    long balance;
};

void deposit(Account *a, long amount) {
    a->balance += amount;
}

int main() {
    Account accounts[..];
    array_push(accounts, Account{ .owner = "ada", .balance = 100 });
    array_push(accounts, Account{ .owner = "grace", .balance = 250 });

    deposit(&accounts[0], 42);

    long total = 0;
    for (Account a : accounts) {
        print("%-6s %5d", a.owner, a.balance);
        total += a.balance;
    }
    print("total  %5d", total);
    return 0;
}
