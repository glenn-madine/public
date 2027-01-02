program Primes;   { Sieve of Eratosthenes }
const
  Max = 5000000;
var
  Composite: array[2..Max] of Boolean;
  I, J, Count: LongInt;
begin
  for I := 2 to Max do
    if not Composite[I] then begin
      Inc(Count);
      if Count <= 20 then Write(I:5);
      if I <= Max div I then begin
        J := I * I;
        while J <= Max do begin
          Composite[J] := True;
          Inc(J, I);
        end;
      end;
    end;
  WriteLn;
  WriteLn(Count, ' primes up to ', Max);
end.
