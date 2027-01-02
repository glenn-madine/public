program AsmDemo;  { Inline 64-bit assembly using Pascal variables by name }

function CountBits(N: LongInt): Integer; assembler;
asm
  mov   eax, N
  xor   ecx, ecx
@Next:
  test  eax, eax
  jz    @Done
  mov   edx, eax
  dec   edx
  and   eax, edx        { clears the lowest set bit }
  inc   ecx
  jmp   @Next
@Done:
  mov   @Result, cx
end;

var
  Vendor: array[1..12] of Char;
  A, B, D: LongInt;
begin
  asm
    push  rbx
    sub   rsp, 8
    xor   eax, eax
    cpuid
    mov   A, ebx
    mov   B, edx
    mov   D, ecx
    add   rsp, 8
    pop   rbx
  end;
  Move(A, Vendor[1], 4);
  Move(B, Vendor[5], 4);
  Move(D, Vendor[9], 4);
  WriteLn('CPU vendor: ', Vendor);
  WriteLn('Bits set in $F0F1: ', CountBits($F0F1));
end.
