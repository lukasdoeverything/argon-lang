fn main() {
    let mut checksum: i64 = 1;
    for i in 0_i64..1000 {
        for j in 0_i64..1000 {
            for k in 0_i64..1000 {
                checksum = (checksum * 1_664_525 + i * 101 + j * 17 + k) % 2_147_483_648;
            }
        }
    }
    println!("checksum={}", checksum);
}
