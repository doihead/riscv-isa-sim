bool write = insn.rs1() != 0;
int csr = validate_csr(insn.csr(), write);
reg_t old = p->get_csr(csr, insn, write);
// For mip, only the software-writable SEIP bit takes part in the read-modify-write.
reg_t rmw = csr == CSR_MIP ? p->get_state()->mip->rmw_read() : old;
if (write) {
  p->put_csr(csr, rmw & ~(reg_t)insn.rs1());
}
WRITE_RD(sext_xlen(old));
serialize();
