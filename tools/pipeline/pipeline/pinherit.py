class Animal:
    def __init__(self, legs: int):
        self.legs = legs
    def leg_count(self) -> int:
        return self.legs
    def describe(self) -> int:
        return self.legs * 100

class Mammal(Animal):
    def __init__(self, legs: int, fur: int):
        super().__init__(legs)
        self.fur = fur
    def fur_density(self) -> int:
        return self.fur
    def describe(self) -> int:
        return super().describe() + self.fur

class Dog(Mammal):
    def __init__(self, fur: int, breed: int):
        super().__init__(4, fur)
        self.breed = breed
    def bark_count(self) -> int:
        return self.breed * 2
    def describe(self) -> int:
        return super().describe() + self.breed

def basic_animal() -> int:
    a = Animal(2)
    return a.leg_count()

def basic_mammal() -> int:
    m = Mammal(4, 7)
    return m.leg_count() + m.fur_density()

def basic_dog() -> int:
    d = Dog(50, 3)
    return d.leg_count() + d.fur_density() + d.bark_count()

def describe_chain() -> int:
    d = Dog(50, 3)
    return d.describe()
