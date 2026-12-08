// jinherit.js — multi-level inheritance, overrides, super chains

class Animal {
    constructor(legs) {
        this.legs = legs;
    }
    leg_count() { return this.legs; }
    describe() { return this.legs * 100; }
}

class Mammal extends Animal {
    constructor(legs, fur) {
        super(legs);
        this.fur = fur;
    }
    fur_density() { return this.fur; }
    describe() { return super.describe() + this.fur; }
}

class Dog extends Mammal {
    constructor(fur, breed) {
        super(4, fur);
        this.breed = breed;
    }
    bark_count() { return this.breed * 2; }
    describe() { return super.describe() + this.breed; }
}

function basic_animal() {
    let a = new Animal(2);
    return a.leg_count();              // 2
}

function basic_mammal() {
    let m = new Mammal(4, 7);
    return m.leg_count() + m.fur_density();   // 4 + 7 = 11
}

function basic_dog() {
    let d = new Dog(50, 3);
    return d.leg_count() + d.fur_density() + d.bark_count();
    // legs (inherited from Animal via 2 forwarders) = 4
    // fur_density (inherited from Mammal via 1 forwarder) = 50
    // bark_count = 6
    // total = 60
}

function describe_chain() {
    let d = new Dog(50, 3);
    return d.describe();
    // Dog.describe = super.describe() + this.breed
    //              = Mammal.describe(self) + 3
    //              = (super.describe() + this.fur) + 3
    //              = (Animal.describe(self) + 50) + 3
    //              = (4 * 100 + 50) + 3
    //              = 453
}
